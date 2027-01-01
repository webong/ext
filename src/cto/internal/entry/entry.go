// Package entry is the cto executable. Run on its own it is a command line (`cto exec|check`).
// Started by a host as the installed package (its entrypoint takes the command socket, so
// EXT_COMMAND_ADDR and EXT_COMMAND_TOKEN are set) it serves ext.sandbox.admission/v1 over the
// connection the host gives it, so one binary is the program and the addon. cto is not an ext
// command: a person or a runner starts the program.
package entry

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"strings"
	"time"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/src/cto/internal/admission"
	"github.com/webong/ext/src/cto/internal/app"
	"github.com/webong/ext/src/cto/internal/sandboxadmission"
)

// maxTimeoutMs is the longest run an admission request may ask for.
const maxTimeoutMs = 24 * 60 * 60 * 1000

// Main runs cto for args (without the program name) and returns the process exit code.
func Main(args []string, stdout, stderr io.Writer) int {
	if hosted() {
		if err := serve(); err != nil {
			fmt.Fprintln(stderr, "cto package:", err)
			return 1
		}
		return 0
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	return app.Run(ctx, "cto", args, os.Stdin, stdout, stderr)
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
	d := pledge.Descriptor{
		APIVersion: pledge.APIVersion,
		Identity: pledge.Identity{
			ID: os.Getenv("EXT_COMMAND_ID"), Revision: os.Getenv("EXT_COMMAND_REVISION"), Version: os.Getenv("EXT_COMMAND_VERSION"),
		},
		// The package manifest declares the same contracts (src/cto/package.json).
		Contracts: []pledge.Contract{
			{ContractRef: pledge.ContractRef{Name: sandboxadmission.ContractName, Version: sandboxadmission.ContractVersion}, Operations: []pledge.Operation{{Name: sandboxadmission.OperationRun}}},
		},
	}
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, method string, payload json.RawMessage) (any, error) {
		if method == sandboxadmission.ContractName+"."+sandboxadmission.OperationRun {
			return admit(ctx, payload)
		}
		return nil, fmt.Errorf("unknown method %q", method)
	}, jsonline.FuncOptions{MaxCallDuration: time.Duration(maxTimeoutMs) * time.Millisecond})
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

// admit serves ext.sandbox.admission/v1 run: an ext.io/v1 envelope in and one out. A refusal is a RemoteError with the stable code of its
// cause, so the consumer can tell a runner without evidence from one that was denied.
func admit(ctx context.Context, payload json.RawMessage) (any, error) {
	var envelope sandboxadmission.RequestEnvelope[sandboxadmission.Request]
	if err := pledge.Decode(payload, &envelope); err != nil {
		return nil, &pledge.RemoteError{Code: sandboxadmission.CodeInvalid, Message: "malformed admission request"}
	}
	request, err := envelope.Open(sandboxadmission.OperationRun)
	if err != nil {
		return nil, &pledge.RemoteError{Code: sandboxadmission.CodeInvalid, Message: err.Error()}
	}
	result, err := admission.Run(ctx, request)
	if err != nil {
		message := err.Error()
		if len(message) > 4000 {
			message = message[:4000]
		}
		return nil, &pledge.RemoteError{Code: admission.Code(err), Message: strings.ToValidUTF8(message, "?")}
	}
	return sandboxadmission.NewResponse(sandboxadmission.OperationRun, result), nil
}
