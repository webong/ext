// selected-browser-peer demonstrates an Ext client and a browser-launched
// Native Messaging application using a reviewed C-backed Ext peer.
package main

import (
	"context"
	"crypto/subtle"
	"encoding/base64"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
)

var selectedContract = plugin.ContractRef{Name: "ext.web.selected", Version: "v1"}
var browserMethod = regexp.MustCompile(`^[a-z][a-z0-9.-]{0,63}$`)

type authenticatedCall struct {
	Credential string          `json:"credential"`
	Input      json.RawMessage `json:"input"`
}

func readCredential(path string) (string, error) {
	// Reject symlinks, special files, and permissions that expose the
	// credential beyond the file owner.
	info, err := os.Lstat(path)
	if err != nil {
		return "", err
	}
	if !info.Mode().IsRegular() || info.Mode().Perm()&0o077 != 0 {
		return "", errors.New("credential must be an owner-private regular file")
	}
	file, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer file.Close()
	actual, err := file.Stat()
	if err != nil {
		return "", err
	}
	if !os.SameFile(info, actual) || actual.Mode().Perm()&0o077 != 0 {
		return "", errors.New("credential file changed while opening it")
	}
	raw, err := io.ReadAll(io.LimitReader(file, 65))
	if err != nil {
		return "", err
	}
	if len(raw) > 64 {
		return "", errors.New("credential file is too large")
	}
	value := strings.TrimSpace(string(raw))
	key, err := base64.RawURLEncoding.Strict().DecodeString(value)
	if err != nil || len(key) != 32 {
		return "", errors.New("credential file must contain 32 random bytes encoded as unpadded base64url")
	}
	return value, nil
}

func verifyRequest(path string, payload json.RawMessage) (json.RawMessage, error) {
	var call authenticatedCall
	if err := plugin.Decode(payload, &call); err != nil || len(call.Input) == 0 {
		return nil, plugin.ErrDenied
	}
	token, err := readCredential(path)
	if err != nil || subtle.ConstantTimeCompare([]byte(token), []byte(call.Credential)) != 1 {
		return nil, plugin.ErrDenied
	}
	return call.Input, nil
}

func describe(identity plugin.Identity, methods []string) (plugin.Descriptor, error) {
	descriptor := plugin.Descriptor{APIVersion: plugin.APIVersion, Identity: identity}
	contract := plugin.Contract{ContractRef: selectedContract}
	capabilities := false
	for _, name := range methods {
		if !browserMethod.MatchString(name) {
			return descriptor, plugin.ErrInvalid
		}
		capabilities = capabilities || name == "capabilities"
		contract.Operations = append(contract.Operations, plugin.Operation{Name: name})
	}
	if !capabilities {
		return descriptor, plugin.ErrInvalid
	}
	descriptor.Contracts = []plugin.Contract{contract}
	return descriptor, descriptor.Validate()
}

func serve(ctx context.Context, directory *peer.Directory, identity plugin.Identity, credentialPath string, in io.Reader, out io.Writer) error {
	if _, err := readCredential(credentialPath); err != nil {
		return err
	}
	relay := openBrowserRelay(ctx, in, out)
	defer relay.close(plugin.ErrClosed)

	handshake, cancel := context.WithTimeout(relay.life, 5*time.Second)
	defer cancel()
	var methods []string
	select {
	case <-handshake.Done():
		return context.Cause(handshake)
	case methods = <-relay.hello:
	}
	descriptor, err := describe(identity, methods)
	if err != nil {
		return err
	}
	// The browser offers the methods. The native application offers an empty
	// method set because it only calls the browser on this Port.
	empty := []string{}
	if err := relay.send(handshake, nativeMessage{Type: "hello", Methods: &empty}); err != nil {
		return err
	}
	checkReview := func(context.Context) error {
		if _, err := readCredential(credentialPath); err != nil {
			return plugin.ErrDenied
		}
		return nil
	}
	publication, err := directory.Publish(relay.life, descriptor, peer.PublishOptions{
		Namespace:   "example.selected-browser",
		CheckReview: checkReview,
		BeforeRenew: checkReview,
		Authorize: func(_ context.Context, req plugin.Request) error {
			_, err := verifyRequest(credentialPath, req.Payload)
			return err
		},
		Invoke: func(ctx context.Context, req plugin.Request) (plugin.Response, error) {
			// Recheck at forwarding so revocation also covers a change
			// between Ext admission and use.
			input, err := verifyRequest(credentialPath, req.Payload)
			if err != nil {
				return plugin.Response{Error: &plugin.RemoteError{Code: "denied", Message: "Caller credential was revoked"}}, nil
			}
			return relay.invoke(ctx, req.Operation, input)
		},
	})
	if err != nil {
		return err
	}
	select {
	case <-publication.Done():
		return publication.Wait()
	case <-relay.life.Done():
		closeErr := publication.Close()
		cause := context.Cause(relay.life)
		if errors.Is(cause, io.EOF) || ctx.Err() != nil {
			return closeErr
		}
		return errors.Join(cause, closeErr)
	}
}

func call(ctx context.Context, directory *peer.Directory, identity plugin.Identity, operation, credentialPath string, input json.RawMessage) (json.RawMessage, error) {
	token, err := readCredential(credentialPath)
	if err != nil {
		return nil, err
	}
	var value json.RawMessage
	if err := plugin.Decode(input, &value); err != nil {
		return nil, err
	}
	request, err := json.Marshal(authenticatedCall{Credential: token, Input: value})
	if err != nil {
		return nil, err
	}
	engine, err := native.Default()
	if err != nil {
		return nil, err
	}
	selection := peer.Selection{Identity: identity, Contract: selectedContract, Operation: operation}
	session, err := directory.Connect(ctx, engine, selection, peer.ConnectOptions{
		Verify: func(_ context.Context, ad peer.Advertisement) error {
			if ad.Descriptor.Identity != identity || ad.BindingDigest() == "" {
				return plugin.ErrDenied
			}
			return nil
		},
		Authorize: func(_ context.Context, request plugin.Request) error {
			if request.Operation != operation || request.Contract != selectedContract {
				return plugin.ErrDenied
			}
			return nil
		},
	})
	if err != nil {
		return nil, err
	}
	defer func() {
		closeCtx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		_ = session.Close(closeCtx)
	}()
	return session.Call(ctx, selectedContract, operation, request)
}

func openDirectory(ledgerLibrary, ledgerPath string) (*peer.Directory, error) {
	if !filepath.IsAbs(ledgerLibrary) || !filepath.IsAbs(ledgerPath) {
		return nil, errors.New("absolute --ledger-library and --ledger paths required")
	}
	n, err := library.Open(ledgerLibrary)
	if err != nil {
		return nil, err
	}
	lib, err := ledger.Bind(n)
	if err != nil {
		return nil, err
	}
	return peer.NewDirectory(lib, ledgerPath)
}

func run(ctx context.Context, args []string, in io.Reader, out io.Writer) error {
	if len(args) < 1 || (args[0] != "serve" && args[0] != "call") {
		return errors.New("usage: selected-browser-peer serve|call --ledger PATH --credential-file PATH")
	}
	command := args[0]
	flags := flag.NewFlagSet(command, flag.ContinueOnError)
	ledgerLibrary := flags.String("ledger-library", os.Getenv("EXT_LEDGER_LIBRARY"), "absolute path to the Ext ledger library")
	ledgerPath := flags.String("ledger", "", "absolute path to the shared file ledger")
	credential := flags.String("credential-file", "", "absolute path to the private caller credential")
	id := flags.String("id", "example/selected-browser", "reviewed Ext provider identity")
	revision := flags.String("revision", "fixture-1", "reviewed Ext provider revision")
	var operation *string
	if command == "call" {
		operation = flags.String("operation", "capabilities", "selected browser operation")
	}
	if err := flags.Parse(args[1:]); err != nil {
		return err
	}
	if flags.NArg() != 0 || !filepath.IsAbs(*credential) {
		return errors.New("expected flags and an absolute --credential-file path")
	}
	directory, err := openDirectory(*ledgerLibrary, *ledgerPath)
	if err != nil {
		return err
	}
	identity := plugin.Identity{ID: *id, Revision: *revision}
	if err := identity.Validate(); err != nil {
		return err
	}
	if command == "serve" {
		return serve(ctx, directory, identity, *credential, in, out)
	}
	if !browserMethod.MatchString(*operation) {
		return plugin.ErrInvalid
	}
	input, err := io.ReadAll(io.LimitReader(in, maxNativeMessage+1))
	if err != nil {
		return err
	}
	if len(input) > maxNativeMessage {
		return errors.New("browser call input exceeds the Native Messaging limit")
	}
	if len(input) == 0 {
		input = []byte("{}")
	}
	result, err := call(ctx, directory, identity, *operation, *credential, input)
	if err != nil {
		return err
	}
	_, err = fmt.Fprintln(out, string(result))
	return err
}

func main() {
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if err := run(ctx, os.Args[1:], os.Stdin, os.Stdout); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return
		}
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
