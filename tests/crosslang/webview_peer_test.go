//go:build darwin

package crosslang_test

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	sealer "github.com/webong/ext/pkg/ext-go/cgoengine/pledge/packages"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/peer"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge/host/store"
	webcontract "github.com/webong/ext/src/ctx/web/contract"
)

func TestExtAppOwnedWebViewPeer(t *testing.T) {
	goFixture := os.Getenv("EXT_GO_PEER_FIXTURE")
	swiftFixture := os.Getenv("EXT_WEBVIEW_PEER_FIXTURE")
	localGuest := os.Getenv("EXT_LOCAL_PEER_GUEST_FIXTURE")
	if goFixture == "" || swiftFixture == "" || localGuest == "" {
		t.Skip("run scripts/webview-peer-macos.sh to build and run the fixtures")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()
	root := t.TempDir()
	checkLocal := openLocalGuestFixture(t, ctx, root, localGuest)
	checkLocal()

	ledgerPath := filepath.Join(root, "ledger")
	goPeer := startPeerFixture(t, ctx, goFixture, "--ledger", ledgerPath)
	if got := goPeer.line(t); got != "ready" {
		t.Fatalf("Go publisher readiness = %q", got)
	}
	app := startPeerFixture(t, ctx, swiftFixture, ledgerPath)
	if got := app.line(t); got != `{"goOwner":"go","ready":true}` {
		t.Fatalf("Swift publisher readiness = %s", got)
	}
	t.Log("Swift verified the Go descriptor and read Go status while publishing its WebView")

	image, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		t.Fatal(err)
	}
	lib, err := ledger.Bind(image)
	if err != nil {
		t.Fatal(err)
	}
	directory, err := peer.NewDirectory(lib, ledgerPath)
	if err != nil {
		t.Fatal(err)
	}
	engine, err := native.Default()
	if err != nil {
		t.Fatal(err)
	}
	connect := func(descriptor pledge.Descriptor) *native.Session {
		t.Helper()
		contract := descriptor.Contracts[0].ContractRef
		session, err := directory.Connect(ctx, engine, peer.Selection{
			Identity: descriptor.Identity,
			Contract: contract,
		}, peer.ConnectOptions{
			Verify: func(_ context.Context, candidate peer.Advertisement) error {
				return pledge.MatchHandshake(descriptor, candidate.Descriptor)
			},
			Authorize: func(_ context.Context, request pledge.Request) error {
				_, err := descriptor.Lookup(request.Contract, request.Operation)
				return err
			},
		})
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = session.Close(context.Background()) })
		return session
	}
	web := pledge.ContractRef{Name: webcontract.WebViewPeerName, Version: webcontract.WebViewPeerVersion}
	webView := connect(pledge.Descriptor{
		APIVersion: pledge.APIVersion,
		Identity:   pledge.Identity{ID: "example/registered-webview", Revision: "fixture-1"},
		Contracts: []pledge.Contract{{
			ContractRef: web,
			Operations: []pledge.Operation{
				{Name: webcontract.WebViewDescribe}, {Name: webcontract.WebViewRequest}, {Name: webcontract.WebViewRun},
			},
		}},
	})
	call := func(op string, input, output any, code string) {
		t.Helper()
		payload, err := json.Marshal(input)
		if err != nil {
			t.Fatal(err)
		}
		result, err := webView.Call(ctx, web, op, payload)
		if code != "" {
			var remote *pledge.RemoteError
			if !errors.As(err, &remote) || remote.Code != code {
				t.Fatalf("%s: expected %s, got %v (%s)", op, code, err, result)
			}
		} else if err != nil {
			t.Fatalf("%s: %v", op, err)
		} else if err := json.Unmarshal(result, output); err != nil {
			t.Fatalf("%s returned %q: %v", op, result, err)
		}
	}
	describe := func() string {
		t.Helper()
		var description webcontract.WebViewDescription
		call(webcontract.WebViewDescribe, webcontract.WebViewDescribeInput{Target: "selected"}, &description, "")
		profile := webcontract.WebViewProfile{Timing: "now", Frames: "main", World: webcontract.WorldIsolated}
		if description.Handle == "" || !slices.Equal(description.ScriptIDs, []string{"increment"}) ||
			!slices.Equal(description.Profiles, []webcontract.WebViewProfile{profile}) || len(description.FutureProfiles) != 0 {
			t.Fatalf("selected view description = %+v", description)
		}
		return description.Handle
	}
	request := func(handle string, approved bool) string {
		t.Helper()
		var response webcontract.WebViewGrant
		code := "denied"
		if approved {
			app.command(t, "approve-once")
			code = ""
		}
		call(webcontract.WebViewRequest, webcontract.WebViewScriptInput{Handle: handle, ScriptID: "increment"}, &response, code)
		if approved && response.Grant == "" {
			t.Fatal("script.request returned an empty grant")
		}
		return response.Grant
	}
	run := func(handle, grant, code string) int {
		t.Helper()
		var response webcontract.WebViewRunResult
		call(webcontract.WebViewRun, webcontract.WebViewRunInput{
			WebViewScriptInput: webcontract.WebViewScriptInput{Handle: handle, ScriptID: "increment"},
			Grant:              grant,
		}, &response, code)
		var result int
		if code == "" {
			if err := json.Unmarshal(response.Result, &result); err != nil {
				t.Fatalf("script returned an invalid result %q: %v", response.Result, err)
			}
		}
		return result
	}
	inspect := func(selected, control string) {
		t.Helper()
		if got := app.exchange(t, "inspect"); got != fmt.Sprintf(`{"control":%q,"selected":%q}`, control, selected) {
			t.Fatalf("fixture state = %s", got)
		}
	}

	handle := describe()
	call(webcontract.WebViewDescribe, webcontract.WebViewDescribeInput{Target: "control"}, nil, "not_found")
	request(handle, false)
	run(handle, "unapproved", "denied")
	inspect("0", "100")
	t.Log("peer could neither select the control view nor execute a script before owner approval")
	grant := request(handle, true)
	if result := run(handle, grant, ""); result != 1 {
		t.Fatalf("approved script result = %d", result)
	}
	run(handle, grant, "denied")
	inspect("1", "100")
	t.Log("peer read result 1 from the selected view; control remained 100; replay was denied")

	for _, step := range []struct {
		command string
		value   string
	}{{"navigate", "0"}, {"replace", "10"}, {"unregister", "10"}} {
		handle := describe()
		grant := request(handle, true)
		app.command(t, step.command)
		run(handle, grant, "stale_handle")
		inspect(step.value, "100")
		t.Logf("%s invalidated the prior handle and grant; control remained 100", step.command)
	}
	call(webcontract.WebViewDescribe, webcontract.WebViewDescribeInput{Target: "selected"}, nil, "not_found")
	if err := webView.Close(ctx); err != nil {
		t.Fatal(err)
	}
	if _, err := webView.Call(ctx, web, webcontract.WebViewDescribe, json.RawMessage(`{"target":"selected"}`)); err == nil {
		t.Fatal("detached session admitted a new call")
	}
	inspect("10", "100")
	checkLocal()
	t.Log("detaching the peer left the Swift app and the consumer's local plugin usable")

	app.command(t, "quit")
	if err := app.wait(); err != nil {
		t.Fatal(err)
	}
	goContract := pledge.ContractRef{Name: "example.embedded", Version: "v1"}
	goSession := connect(pledge.Descriptor{
		APIVersion: pledge.APIVersion,
		Identity:   pledge.Identity{ID: "example/embedded-go", Revision: "fixture-1"},
		Contracts: []pledge.Contract{{
			ContractRef: goContract,
			Operations:  []pledge.Operation{{Name: "status"}},
		}},
	})
	if result, err := goSession.Call(ctx, goContract, "status", nil); err != nil || string(result) != `{"owner":"go"}` {
		t.Fatalf("Go owner after Swift withdrawal = %s, %v", result, err)
	}
	t.Log("the independently owned Go publisher remained callable after Swift withdrew")
}

func openLocalGuestFixture(t *testing.T, ctx context.Context, root, guest string) func() {
	t.Helper()
	source := filepath.Join(root, "local-guest")
	if err := os.Mkdir(source, 0700); err != nil {
		t.Fatal(err)
	}
	binary, err := os.ReadFile(guest)
	if err != nil {
		t.Fatal(err)
	}
	executable := filepath.Join(source, "provider")
	if err := os.WriteFile(executable, binary, 0700); err != nil {
		t.Fatal(err)
	}
	contract := pledge.Contract{
		ContractRef: pledge.ContractRef{Name: "example.local", Version: "v1"},
		Operations:  []pledge.Operation{{Name: "status"}},
	}
	pkg, err := sealer.ExecutableManifest("local-guest", "1.0.0", []pledge.Contract{contract}, executable)
	if err != nil {
		t.Fatal(err)
	}
	data, err := json.Marshal(pkg)
	if err != nil {
		t.Fatal(err)
	}
	manifestPath := filepath.Join(source, "plugin.json")
	if err := os.WriteFile(manifestPath, data, 0600); err != nil {
		t.Fatal(err)
	}
	packages, err := store.New(filepath.Join(root, "installed"), store.Limits{})
	if err != nil {
		t.Fatal(err)
	}
	installed, err := packages.Install(source)
	if err != nil {
		t.Fatal(err)
	}
	instance, err := host.Open(ctx, installed, host.Options{})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = instance.Close() })
	return func() {
		t.Helper()
		var reply json.RawMessage
		if err := instance.Call(ctx, "example.local.status", nil, &reply); err != nil || string(reply) != "{}" {
			t.Fatalf("local plugin = %s, %v", reply, err)
		}
	}
}

type peerFixture struct {
	cmd    *exec.Cmd
	input  io.WriteCloser
	output *bufio.Scanner
	waited bool
}

func startPeerFixture(t *testing.T, ctx context.Context, executable string, args ...string) *peerFixture {
	t.Helper()
	cmd := exec.CommandContext(ctx, executable, args...)
	cmd.Stderr = os.Stderr
	input, err := cmd.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	output, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	fixture := &peerFixture{cmd: cmd, input: input, output: bufio.NewScanner(output)}
	t.Cleanup(func() {
		if !fixture.waited {
			_ = cmd.Process.Kill()
			_ = fixture.wait()
		}
	})
	return fixture
}

func (p *peerFixture) line(t *testing.T) string {
	t.Helper()
	if !p.output.Scan() {
		t.Fatalf("%s stopped before its next response: %v", filepath.Base(p.cmd.Path), p.output.Err())
	}
	return p.output.Text()
}

func (p *peerFixture) exchange(t *testing.T, command string) string {
	t.Helper()
	if _, err := fmt.Fprintln(p.input, command); err != nil {
		t.Fatal(err)
	}
	return p.line(t)
}

func (p *peerFixture) command(t *testing.T, command string) {
	t.Helper()
	if got := p.exchange(t, command); got != fmt.Sprintf(`{"command":%q}`, command) {
		t.Fatalf("%s = %s", command, got)
	}
}

func (p *peerFixture) wait() error {
	p.waited = true
	return p.cmd.Wait()
}
