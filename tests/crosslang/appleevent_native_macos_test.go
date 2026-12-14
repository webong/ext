//go:build darwin

package crosslang_test

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/src/ctx/system/service/appleevent"
)

func TestNativeAppleEventCommandsThroughExt(t *testing.T) {
	receiver := os.Getenv("EXT_APPLE_EVENT_SELECTED_STATE")
	control := os.Getenv("EXT_APPLE_EVENT_CONTROL_STATE")
	publisher := os.Getenv("EXT_APPLE_EVENT_PUBLISHER")
	deniedPublisher := os.Getenv("EXT_APPLE_EVENT_DENIED_PUBLISHER")
	if receiver == "" || control == "" || publisher == "" || deniedPublisher == "" {
		t.Skip("run scripts/appleevent-macos.sh with an owner signing identity")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Second)
	defer cancel()
	readState := func(path string) struct {
		PID   int `json:"pid"`
		Count int `json:"count"`
	} {
		t.Helper()
		var state struct {
			PID   int `json:"pid"`
			Count int `json:"count"`
		}
		data, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		if err := json.Unmarshal(data, &state); err != nil {
			t.Fatal(err)
		}
		return state
	}
	selectedPID := readState(receiver).PID

	image, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		t.Fatal(err)
	}
	lib, err := ledger.Bind(image)
	if err != nil {
		t.Fatal(err)
	}
	engine, err := native.Default()
	if err != nil {
		t.Fatal(err)
	}
	ref := plugin.ContractRef{Name: appleevent.Name, Version: appleevent.Version}
	descriptor := plugin.Descriptor{APIVersion: plugin.APIVersion,
		Identity:  plugin.Identity{ID: "fixture/apple-event", Revision: "fixture-1"},
		Contracts: []plugin.Contract{{ContractRef: ref, Operations: []plugin.Operation{{Name: appleevent.Describe}, {Name: appleevent.Invoke}}}}}
	open := func(executable, directory string) (*peerFixture, *native.Session) {
		t.Helper()
		app := startAppleEventApp(t, ctx, executable, "publisher", directory, strconv.Itoa(selectedPID))
		peers, err := peer.NewDirectory(lib, directory)
		if err != nil {
			t.Fatal(err)
		}
		session, err := peers.Connect(ctx, engine, peer.Selection{Identity: descriptor.Identity, Contract: ref}, peer.ConnectOptions{
			Verify: func(_ context.Context, candidate peer.Advertisement) error {
				return plugin.MatchHandshake(descriptor, candidate.Descriptor)
			},
			Authorize: func(_ context.Context, request plugin.Request) error {
				_, err := descriptor.Lookup(request.Contract, request.Operation)
				return err
			},
		})
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = session.Close(context.Background()) })
		return app, session
	}
	call := func(session *native.Session, operation string, input any, code string) json.RawMessage {
		t.Helper()
		payload, err := json.Marshal(input)
		if err != nil {
			t.Fatal(err)
		}
		result, err := session.Call(ctx, ref, operation, payload)
		if code != "" {
			var remote *plugin.RemoteError
			if !errors.As(err, &remote) || remote.Code != code {
				t.Fatalf("%s: want %s, got %v", operation, code, err)
			}
		} else if err != nil {
			t.Fatalf("%s: %v", operation, err)
		}
		return result
	}
	describe := func(session *native.Session) map[string]appleevent.Command {
		t.Helper()
		var result appleevent.Description
		if err := json.Unmarshal(call(session, appleevent.Describe, struct{}{}, ""), &result); err != nil {
			t.Fatal(err)
		}
		if len(result.Commands) != 3 {
			t.Fatalf("commands = %+v", result.Commands)
		}
		commands := map[string]appleevent.Command{}
		for _, command := range result.Commands {
			if command.Handle == "" || command.Target.ProcessIdentifier != int32(selectedPID) ||
				command.Target.BundleIdentifier != "dev.ext.fixture.apple-event.receiver" || command.Target.LaunchMilliseconds <= 0 {
				t.Fatalf("unapproved target advertised: %+v", command)
			}
			commands[command.ID] = command
		}
		return commands
	}
	input := func(command appleevent.Command, value string) appleevent.Invocation {
		encoded, _ := json.Marshal(value)
		return appleevent.Invocation{Command: command.ID, Handle: command.Handle,
			Arguments: map[string]appleevent.Value{"text": {Type: appleevent.String, Value: encoded}}}
	}
	count := func(path string) int { return readState(path).Count }

	app, session := open(publisher, filepath.Join(t.TempDir(), "ledger"))
	commands := describe(session)
	request := input(commands["echo"], "approved")
	call(session, appleevent.Invoke, request, "denied")
	if count(receiver) != 0 || count(control) != 0 {
		t.Fatal("owner denial delivered native events")
	}
	unknown := request
	unknown.Command = "unregistered"
	call(session, appleevent.Invoke, unknown, "denied")
	app.command(t, "approve-once")
	call(session, appleevent.Invoke, map[string]any{"command": request.Command, "handle": request.Handle,
		"arguments": request.Arguments, "target": "control"}, "invalid")
	call(session, appleevent.Invoke, input(commands["echo"], strings.Repeat("x", 256)), "too_large")
	if count(receiver) != 0 || count(control) != 0 {
		t.Fatal("invalid request delivered a native event")
	}

	// Only the fixture owner requests system Automation consent. This does not
	// deliver an event and never changes any system privacy settings directly.
	app.command(t, "request-consent")
	var reply appleevent.Value
	if err := json.Unmarshal(call(session, appleevent.Invoke, request, ""), &reply); err != nil {
		t.Fatal(err)
	}
	if reply.Type != appleevent.String || string(reply.Value) != `"reply:approved"` {
		t.Fatalf("typed reply = %+v", reply)
	}
	if count(receiver) != 1 || count(control) != 0 {
		t.Fatal("event did not stay on approved receiver")
	}
	app.command(t, "approve-once")
	call(session, appleevent.Invoke, input(commands["large-reply"], "approved"), "too_large")
	app.command(t, "approve-once")
	call(session, appleevent.Invoke, input(commands["slow"], "approved"), "timeout")
	app.command(t, "replace")
	call(session, appleevent.Invoke, request, "stale")
	app.command(t, "unregister")
	call(session, appleevent.Invoke, request, "denied")
	app.command(t, "quit")
	if err := app.wait(); err != nil {
		t.Fatal(err)
	}
	if got := count(receiver); got != 3 {
		t.Fatalf("selected received %d events; want 3", got)
	}
	if got := count(control); got != 0 {
		t.Fatalf("control received %d events", got)
	}

	// A separately ad-hoc-signed, hardened sender without the Automation
	// entitlement fails through the OS, even after owner approval.
	denied, deniedSession := open(deniedPublisher, filepath.Join(t.TempDir(), "denied-ledger"))
	deniedCommands := describe(deniedSession)
	denied.command(t, "approve-once")
	call(deniedSession, appleevent.Invoke, input(deniedCommands["echo"], "blocked"), "denied")
	denied.command(t, "quit")
	if err := denied.wait(); err != nil {
		t.Fatal(err)
	}
	if count(receiver) != 3 || count(control) != 0 {
		t.Fatal("OS-denied sender delivered an event")
	}
	missing, missingSession := open(publisher, filepath.Join(t.TempDir(), "missing-ledger"))
	missingCommands := describe(missingSession)
	if err := syscall.Kill(selectedPID, 0); err != nil {
		t.Fatalf("selected app did not survive owner detach: %v", err)
	}
	selectedProcess, err := os.FindProcess(selectedPID)
	if err != nil {
		t.Fatal(err)
	}
	if err := selectedProcess.Kill(); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 100 && syscall.Kill(selectedPID, 0) == nil; i++ {
		time.Sleep(10 * time.Millisecond)
	}
	missing.command(t, "approve-once")
	call(missingSession, appleevent.Invoke, input(missingCommands["echo"], "absent"), "not_found")
	missing.command(t, "quit")
	if err := missing.wait(); err != nil {
		t.Fatal(err)
	}
	if count(receiver) != 3 || count(control) != 0 {
		t.Fatal("absent-target call changed fixture state")
	}
	t.Log("Signed Ext owner: typed reply, owner/target denial, reply bounds, timeout, stale replacement, detach, target survival, absent target and OS denial verified; control received zero events")
}

// LaunchServices supplies the sender's application identity to macOS Automation.
// Named pipes keep the fixture's owner controls separate from its Ext peer.
func startAppleEventApp(t *testing.T, ctx context.Context, bundle string, args ...string) *peerFixture {
	t.Helper()
	root := t.TempDir()
	inputPath, outputPath := filepath.Join(root, "input"), filepath.Join(root, "output")
	for _, path := range []string{inputPath, outputPath} {
		if err := syscall.Mkfifo(path, 0600); err != nil {
			t.Fatal(err)
		}
	}
	input, err := os.OpenFile(inputPath, os.O_RDWR, 0600)
	if err != nil {
		t.Fatal(err)
	}
	output, err := os.OpenFile(outputPath, os.O_RDWR, 0600)
	if err != nil {
		t.Fatal(err)
	}
	errorPath := filepath.Join(root, "stderr")
	launch := []string{"-n", "-W", "--stdin", inputPath, "--stdout", outputPath, "--stderr", errorPath, bundle, "--args"}
	cmd := exec.CommandContext(ctx, "/usr/bin/open", append(launch, args...)...)
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	fixture := &peerFixture{cmd: cmd, input: input, output: bufio.NewScanner(output)}
	var process *os.Process
	t.Cleanup(func() {
		if process != nil && !fixture.waited {
			_ = process.Kill()
		}
		_ = input.Close()
		_ = output.Close()
		if !fixture.waited {
			_ = cmd.Process.Kill()
			_ = fixture.wait()
		}
		if data, err := os.ReadFile(errorPath); err == nil && len(data) != 0 {
			if strings.Contains(string(data), "reply:approved") {
				t.Error("native reply leaked to diagnostics")
			}
			t.Logf("fixture stderr: %s", data)
		}
	})
	// Opening both FIFO ends prevents a launch deadlock. Closing on context
	// expiry also makes a failed startup terminate the scanner promptly.
	go func() { <-ctx.Done(); _ = output.Close() }()
	var readiness struct {
		Ready bool `json:"ready"`
		PID   int  `json:"pid"`
	}
	if err := json.Unmarshal([]byte(fixture.line(t)), &readiness); err != nil || !readiness.Ready || readiness.PID <= 0 {
		t.Fatalf("signed app readiness: %+v, %v", readiness, err)
	}
	process, err = os.FindProcess(readiness.PID)
	if err != nil {
		t.Fatal(err)
	}
	return fixture
}
