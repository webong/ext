// Package entry is the ctn executable. Run on its own it is a command line. Started by ext as an
// installed package (EXT_COMMAND_ADDR and EXT_COMMAND_TOKEN set) it serves ext.command/v1 over the
// connection ext gives it, and ext routes its ext.sandbox.admission/v1 calls to the package that serves
// them. It also serves ext.content.verify/v1, the contract behind `ctn verify`. Run on its own there is no
// ext.sandbox.admission/v1 route, so ctn verify reports content as unverified.
package entry

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"strings"
	"time"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/src/ctn/internal/app"
	"github.com/webong/ext/src/ctn/internal/contentverify"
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
	d := descriptor()
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, method string, payload json.RawMessage) (any, error) {
		if method == contentverify.ContractName+"."+contentverify.OperationRun {
			return verify(ctx, payload)
		}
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
	}, jsonline.FuncOptions{MaxCallDuration: 61 * time.Minute})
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

// descriptor is what the guest declares. The package manifest (src/ctn/package.json) declares the
// same contracts and requires ext.sandbox.admission/v1, which ext routes to the package that serves it.
func descriptor() pledge.Descriptor {
	d := pledge.Descriptor{
		APIVersion: pledge.APIVersion,
		Identity: pledge.Identity{
			ID: os.Getenv("EXT_COMMAND_ID"), Revision: os.Getenv("EXT_COMMAND_REVISION"), Version: os.Getenv("EXT_COMMAND_VERSION"),
		},
		Contracts: []pledge.Contract{
			{ContractRef: pledge.ContractRef{Name: "ext.command", Version: "v1"}, Operations: []pledge.Operation{{Name: "run", Progress: true}}},
			{ContractRef: pledge.ContractRef{Name: contentverify.ContractName, Version: contentverify.ContractVersion}, Operations: []pledge.Operation{{Name: contentverify.OperationRun}}},
		},
		Reverse: []pledge.Contract{{ContractRef: pledge.ContractRef{Name: "ext.sandbox.admission", Version: "v1"}, Operations: []pledge.Operation{{Name: "run"}}}},
	}
	return d
}

// verify serves ext.content.verify/v1 run. A failure is a RemoteError with the contract's stable code.
func verify(ctx context.Context, payload json.RawMessage) (any, error) {
	var request contentverify.Request
	decoder := json.NewDecoder(bytes.NewReader(payload))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&request); err != nil || decoder.More() {
		return nil, &pledge.RemoteError{Code: contentverify.CodeInvalid, Message: "malformed verify request"}
	}
	result, err := app.Verify(ctx, request)
	if err != nil {
		var failure *app.VerifyError
		if !errors.As(err, &failure) {
			failure = &app.VerifyError{Code: contentverify.CodeUnavailable, Message: err.Error()}
		}
		message := failure.Message
		if len(message) > 4000 {
			message = message[:4000]
		}
		return nil, &pledge.RemoteError{Code: failure.Code, Message: strings.ToValidUTF8(message, "?")}
	}
	return result, nil
}
