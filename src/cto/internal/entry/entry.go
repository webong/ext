// Package entry is the cto executable. Run on its own it is a command line (`cto exec|check`).
// Started by a host as the installed package (its entrypoint takes the command socket, so
// EXT_COMMAND_ADDR and EXT_COMMAND_TOKEN are set) it serves ext.sandbox.admission/v1 over the
// connection the host gives it, so one binary is the program and the addon. cto is not an ext
// command: a person or a runner starts the program.
package entry

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"os/signal"
	"strings"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/processgraph"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
	"github.com/webong/ext/src/cto/internal/admission"
	"github.com/webong/ext/src/cto/internal/app"
	"github.com/webong/ext/src/cto/internal/processowner"
	"github.com/webong/ext/src/cto/internal/sandboxadmission"
	"github.com/webong/ext/src/cto/sandbox"
)

// Main runs cto for args (without the program name) and returns the process exit code.
func Main(args []string, stdout, stderr io.Writer) int {
	// The confined child of `exec`: the same executable, re-entered under the sandbox's process owner.
	if len(args) > 1 && args[0] == "--ext-cto-exec" {
		return app.Run(args[1], args[2:], stdout, stderr)
	}
	if hosted() {
		if err := serve(); err != nil {
			fmt.Fprintln(stderr, "cto package:", err)
			return 1
		}
		return 0
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	return run(ctx, "cto", args, stdout, stderr)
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
			{ContractRef: pledge.ContractRef{Name: sandbox.AdmissionContractName, Version: sandbox.AdmissionContractVersion}, Operations: []pledge.Operation{{Name: sandbox.AdmissionRun}}},
		},
	}
	guest, err := jsonline.NewFuncGuest(d, func(ctx context.Context, method string, payload json.RawMessage) (any, error) {
		if method == sandbox.AdmissionContractName+"."+sandbox.AdmissionRun {
			return admit(ctx, payload)
		}
		return nil, fmt.Errorf("unknown method %q", method)
	}, jsonline.FuncOptions{MaxCallDuration: time.Duration(sandbox.MaxAdmissionTimeoutMs) * time.Millisecond})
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
	var envelope sandboxadmission.RequestEnvelope[sandbox.AdmissionRequest]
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

func run(ctx context.Context, name string, args []string, stdout, stderr io.Writer) int {
	if len(args) == 0 || args[0] != "exec" {
		return app.Run(name, args, stdout, stderr)
	}
	self, err := os.Executable()
	if err != nil {
		fmt.Fprintln(stderr, "cto:", err)
		return 1
	}
	child := exec.Command(self, append([]string{"--ext-cto-exec", name}, args...)...)
	child.Stdin, child.Stdout, child.Stderr = os.Stdin, stdout, stderr
	child.Env = os.Environ()
	files, err := attachFDs(child, args, []string{"--launch-fd", "--status-fd"})
	if err != nil {
		fmt.Fprintln(stderr, "cto:", err)
		return 1
	}
	defer func() {
		for _, file := range files {
			_ = file.Close()
		}
	}()
	graph, err := processowner.Open()
	if err != nil {
		fmt.Fprintln(stderr, "cto:", err)
		return 1
	}
	defer graph.Close()
	err = processgraph.Run(ctx, graph, child)
	if err == nil {
		return 0
	}
	var exit *processgraph.ExitError
	if errors.As(err, &exit) {
		return exit.ExitCode()
	}
	fmt.Fprintln(stderr, "cto:", err)
	return 1
}
