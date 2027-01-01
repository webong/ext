// Package entry is the ctn executable. Run on its own it is a command line. Started by a host as
// the installed package (its entrypoint takes the command socket, so EXT_COMMAND_ADDR and
// EXT_COMMAND_TOKEN are set) it serves ext.content.verify/v1, the contract behind `ctn verify`, and
// the host routes its ext.sandbox.admission/v1 calls to the package that serves them. ctn is not an
// ext command: a person runs the program. Run on its own, ctn is the host of that call itself.
package entry

import (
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

// hosted reports whether a host started this process as the guest of the installed package.
func hosted() bool {
	return os.Getenv("EXT_COMMAND_ADDR") != "" || os.Getenv("EXT_COMMAND_TOKEN") != ""
}

func serve() error {
	address, token := os.Getenv("EXT_COMMAND_ADDR"), os.Getenv("EXT_COMMAND_TOKEN")
	if address == "" || len(token) != 64 {
		return fmt.Errorf("the package guest requires a host connection")
	}
	d := descriptor()
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, method string, payload json.RawMessage) (any, error) {
		if method == contentverify.ContractName+"."+contentverify.OperationRun {
			return verify(ctx, payload)
		}
		return nil, fmt.Errorf("unknown method %q", method)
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
// same contracts and requires ext.sandbox.admission/v1, which the host routes to the package that serves it.
func descriptor() pledge.Descriptor {
	d := pledge.Descriptor{
		APIVersion: pledge.APIVersion,
		Identity: pledge.Identity{
			ID: os.Getenv("EXT_COMMAND_ID"), Revision: os.Getenv("EXT_COMMAND_REVISION"), Version: os.Getenv("EXT_COMMAND_VERSION"),
		},
		Contracts: []pledge.Contract{
			{ContractRef: pledge.ContractRef{Name: contentverify.ContractName, Version: contentverify.ContractVersion}, Operations: []pledge.Operation{{Name: contentverify.OperationRun}}},
		},
		Reverse: []pledge.Contract{{ContractRef: pledge.ContractRef{Name: "ext.sandbox.admission", Version: "v1"}, Operations: []pledge.Operation{{Name: "run"}}}},
	}
	return d
}

// verify serves ext.content.verify/v1 run: an ext.io/v1 envelope in and one out, whose outcome is
// the verdict. A failure is a RemoteError with the contract's stable code.
func verify(ctx context.Context, payload json.RawMessage) (any, error) {
	var envelope contentverify.RequestEnvelope[contentverify.Request]
	if err := pledge.Decode(payload, &envelope); err != nil {
		return nil, &pledge.RemoteError{Code: contentverify.CodeInvalid, Message: "malformed verify request"}
	}
	request, err := envelope.Open(contentverify.OperationRun)
	if err != nil {
		return nil, &pledge.RemoteError{Code: contentverify.CodeInvalid, Message: err.Error()}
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
	return contentverify.NewResponse(contentverify.OperationRun, result), nil
}
