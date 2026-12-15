// Package entry is the ctn executable. Run on its own it is a command line. Started by ext as an
// installed package (EXT_COMMAND_ADDR and EXT_COMMAND_TOKEN set) it serves ext.command/v1 over the
// connection ext gives it, and ext routes its cto.admission/v1 calls to the package that serves
// them. Run on its own there is no such route, so ctn verify reports content as unverified.
package entry

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"

	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/src/ctn/internal/app"
)

// Main runs ctn for args (without the program name) and returns the process exit code.
func Main(args []string, stdout, stderr io.Writer) int {
	if hosted() {
		if err := serve(); err != nil {
			fmt.Fprintln(stderr, "ctn package:", err)
			return 1
		}
		return 0
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	return app.RunContext(ctx, args, stdout, stderr)
}

// hosted reports whether ext started this process as the guest of an installed package.
func hosted() bool {
	return os.Getenv("EXT_COMMAND_ADDR") != "" || os.Getenv("EXT_COMMAND_TOKEN") != ""
}

func serve() error {
	address, token := os.Getenv("EXT_COMMAND_ADDR"), os.Getenv("EXT_COMMAND_TOKEN")
	if address == "" || len(token) != 64 {
		return fmt.Errorf("command guest requires an ext connection")
	}
	d := plugin.Descriptor{
		APIVersion: plugin.APIVersion,
		Identity: plugin.Identity{
			ID: os.Getenv("EXT_COMMAND_ID"), Revision: os.Getenv("EXT_COMMAND_REVISION"), Version: os.Getenv("EXT_COMMAND_VERSION"),
		},
		// The package manifest declares the same descriptor and requires cto.admission/v1,
		// which ext routes to the CTO package (cmd/ext/internal/pkgcmd.ProductManifest).
		Contracts: []plugin.Contract{{ContractRef: plugin.ContractRef{Name: "ext.command", Version: "v1"}, Operations: []plugin.Operation{{Name: "run", Progress: true}}}},
		Reverse:   []plugin.Contract{{ContractRef: plugin.ContractRef{Name: "cto.admission", Version: "v1"}, Operations: []plugin.Operation{{Name: "run"}}}},
	}
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, method string, payload json.RawMessage) (any, error) {
		if method != "ext.command.run" {
			return nil, fmt.Errorf("unknown command method")
		}
		var request struct {
			Command string   `json:"command"`
			Args    []string `json:"args"`
		}
		if err := json.Unmarshal(payload, &request); err != nil {
			return nil, err
		}
		if request.Command != "ctn" {
			return nil, fmt.Errorf("command %q is not served by CTN", request.Command)
		}
		return struct {
			Exit int `json:"exit"`
		}{app.RunContext(ctx, request.Args, os.Stdout, os.Stderr)}, nil
	}, jsonline.FuncOptions{})
	if err != nil {
		return err
	}
	conn, err := net.Dial("tcp", address)
	if err != nil {
		return err
	}
	if _, err := io.WriteString(conn, token+"\n"); err != nil {
		_ = conn.Close()
		return err
	}
	return jsonline.ServeGuest(context.Background(), conn, guest)
}
